package aiwnios.runtime;

import air.runtime.NativeMemory;
import air.runtime.TaskContext;
import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.ArrayDeque;

/** Owns a scoped Java-host terminal task launched through the guest keyboard shortcut. */
public final class HcrtTerminal {
    private static final long FS = 0xf0;
    private static final MethodType SIGNATURE = MethodType.methodType(void.class, long.class);
    private static final String SMOKE_INPUT = "21*2+9;\n1 + ;\n5*17;\n";
    private final HcrtTaskRuntime runtime;
    private final GuestEnvironment env;
    private final GuestHostIO.Task adamIo;
    private final HcrtKeyboard keyboard;
    private final HcrtMouse mouse;
    private final HcrtKernel kernel;
    private final GuestWindow window;
    private final FocusedInput input;
    private final Console console;
    private final long adam = TaskContext.load(0, FS);
    private final long focus = HcrtKeyboard.focus();
    private boolean openRequested, finished;
    private long child;

    /** Mirror guest terminal output into the optional Swing terminal view. */
    public static final class Console extends OutputStream {
        private volatile GuestWindow window;

        @Override
        public void write(int character) {
            System.out.write(character);
            GuestWindow active = window;
            if (active != null)
                active.terminalOutput(Character.toString(character & 255));
        }

        @Override
        public void write(byte[] text, int offset, int size) {
            System.out.write(text, offset, size);
            GuestWindow active = window;
            if (active != null)
                active.terminalOutput(new String(text, offset, size, StandardCharsets.UTF_8));
        }

        @Override
        public void flush() {
            System.out.flush();
        }
    }

    /** Bounded terminal queue that can only be read by the focused scheduled task. */
    public static final class FocusedInput extends InputStream {
        private final ArrayDeque<Integer> pending = new ArrayDeque<>();
        private final ByteArrayOutputStream editing = new ByteArrayOutputStream();
        private long task, focusCell;
        private boolean ended;
        private long received;

        void attach(long task, long focusCell) {
            if (this.task != 0 || task == 0 || NativeMemory.load(focusCell, 8) != task)
                throw new IllegalStateException("Terminal input must belong to the focused child");
            this.task = task;
            this.focusCell = focusCell;
        }

        void post(int c) {
            if (task == 0 || NativeMemory.load(focusCell, 8) != task || ended)
                return;
            if (c == 4) {
                for (byte b : editing.toByteArray()) {
                    if (pending.size() >= 4096)
                        throw new IllegalStateException("Terminal input queue is full");
                    pending.addLast(Byte.toUnsignedInt(b));
                }
                editing.reset();
                finish();
            } else if (c == '\b' && editing.size() > 0) {
                byte[] bytes = editing.toByteArray();
                editing.reset();
                editing.write(bytes, 0, bytes.length - 1);
            } else if (c == '\r' || c == '\n') {
                if (pending.size() + editing.size() + 1 > 4096)
                    throw new IllegalStateException("Terminal line queue is full");
                for (byte b : editing.toByteArray())
                    pending.addLast(Byte.toUnsignedInt(b));
                pending.addLast((int) '\n');
                editing.reset();
            } else if (c >= 32 && c < 127 && editing.size() < 4095)
                editing.write(c);
        }

        @Override
        public int read() {
            if (task == 0 || TaskContext.load(0, FS) != task || NativeMemory.load(focusCell, 8) != task)
                throw new IllegalStateException("Terminal input belongs to a different guest task");
            while (pending.isEmpty()) {
                if (ended)
                    return -1;
                GuestScheduler.yieldTask();
            }
            received++;
            return pending.removeFirst();
        }

        /** Buffered terminal I/O may fill a large buffer. Wait for the first byte
         * only, then return queued bytes rather than waiting for another command. */
        @Override
        public int read(byte[] bytes, int offset, int size) {
            java.util.Objects.checkFromIndexSize(offset, size, bytes.length);
            if (size == 0)
                return 0;
            int first = read();
            if (first < 0)
                return -1;
            bytes[offset] = (byte) first;
            int count = 1;
            while (count < size && !pending.isEmpty()) {
                bytes[offset + count++] = (byte) (int) pending.removeFirst();
                received++;
            }
            return count;
        }

        void finish() {
            ended = true;
        }
    }

    private HcrtTerminal(HcrtTaskRuntime runtime, GuestEnvironment env, GuestHostIO.Task task,
            HcrtKeyboard keyboard, HcrtMouse mouse, GuestWindow window, FocusedInput input, Console console) {
        this.runtime = runtime;
        this.env = env;
        this.adamIo = task;
        this.keyboard = keyboard;
        this.mouse = mouse;
        this.kernel = HcrtKernel.boundKernel();
        this.window = window;
        this.input = input;
        this.console = console;
    }

    /** Test mode sends scancodes through the same GuestDisplay queue as Swing. */
    public static void run(HcrtTaskRuntime runtime, GuestEnvironment env, GuestHostIO.Task task,
            HcrtKeyboard keyboard, HcrtMouse mouse, FocusedInput input, Console console, boolean desktop)
            throws Exception {
        try (var window = desktop ? GuestWindow.open(env.display(), "Aiwnios: Ctrl+Alt+T opens a terminal")
                                  : null) {
            new HcrtTerminal(runtime, env, task, keyboard, mouse, window, input, console).run();
        } catch (Exception e) {
            throw e;
        } catch (Error e) {
            throw e;
        } catch (Throwable t) {
            throw new IllegalStateException("HolyC terminal task failed", t);
        }
    }

    private void run() throws Throwable {
        if (NativeMemory.load(focus, 8) != adam)
            throw new IllegalStateException("Boot keyboard focus is not Adam");
        long scratch = DataHeap.calloc(8, 0);
        if (scratch == 0)
            throw new OutOfMemoryError("Desktop input scratch");
        try (var launcher = kernel.terminalLauncher(() -> openRequested = true)) {
            if (window != null) {
                long shortcut = keyboard.keyScan('t', true);
                window.addTerminal(() -> env.display().postKey('t', shortcut));
                console.window = window;
            }
            if (window == null) {
                post('9', false); // This belongs to Adam, not the terminal.
                post('t', true);
            }
            while (!openRequested) {
                if (window != null && window.closeRequested())
                    return;
                deliver(scratch, false);
                if (window == null && !openRequested)
                    throw new AssertionError("Guest Ctrl+Alt+T did not fire");
                if (!openRequested)
                    Thread.sleep(4);
            }
            if (window != null)
                window.revealTerminal();
            MethodHandles.Lookup lookup = MethodHandles.lookup();
            MethodHandle desktop =
                    lookup.findVirtual(HcrtTerminal.class, "desktopEntry", SIGNATURE).bindTo(this);
            MethodHandle terminal =
                    lookup.findVirtual(HcrtTerminal.class, "terminalEntry", SIGNATURE).bindTo(this);
            HcrtDynamicSpawn.runManaged(runtime, desktop, terminal);
            if (NativeMemory.load(focus, 8) != adam)
                throw new AssertionError("Terminal teardown did not restore Adam's focus");
            if (window != null) {
                window.terminalOutput("The terminal task has exited. Close the window to stop Aiwnios.\n");
                while (!window.closeRequested())
                    Thread.sleep(25);
            }
        } finally {
            console.window = null;
            DataHeap.free(scratch);
        }
    }

    private void desktopEntry(long target) throws Throwable {
        try (var platform = env.enter(adamIo); var keyWorker = keyboard.enterWorker();
                var mouseWorker = mouse.enterWorker(); var coreWorker = kernel.enterWorker()) {
            long name = DataHeap.calloc(9, adam), scratch = 0;
            try {
                scratch = DataHeap.calloc(8, adam);
                if (name == 0 || scratch == 0)
                    throw new OutOfMemoryError("Desktop terminal task metadata");
                runtime.data().allocation(name).setString(0, "Terminal");
                child = HcrtDynamicSpawn.spawn(target, 0, name, -1, adam, 0, runtime.runnableFlag());
                if (child == 0 || child == adam)
                    throw new IllegalStateException("Could not start guest terminal task");
                NativeMemory.store(focus, child, 8);
                input.attach(child, focus);
                // Let the actual child display the prompt and wait before input is posted.
                GuestScheduler.yieldTask();
                if (window == null) {
                    for (char key : SMOKE_INPUT.toCharArray())
                        post(key, false);
                    if (!env.display().postKey(0, keyboard.controlScan('d')))
                        throw new IllegalStateException("Desktop keyboard queue is full");
                }
                long deadline = System.nanoTime() + 5_000_000_000L;
                while (!finished) {
                    if (window == null && System.nanoTime() - deadline >= 0)
                        throw new AssertionError("Focused terminal did not consume the submitted key line");
                    if (window != null && window.closeRequested())
                        input.finish();
                    if (deliver(scratch, true) == 0 && !finished)
                        Thread.sleep(4);
                    GuestScheduler.yieldTask();
                }
            } finally {
                input.finish();
                NativeMemory.store(focus, adam, 8);
                DataHeap.free(scratch);
                DataHeap.free(name);
            }
        }
    }

    private void terminalEntry(long ignored) throws Throwable {
        long self = TaskContext.load(0, FS);
        if (self != child || self == adam || NativeMemory.load(focus, 8) != self)
            throw new IllegalStateException("Terminal did not run as its own focused guest task");
        var taskIo = env.io().newTask(runtime.data(), 'T');
        try (var platform = env.enter(taskIo)) {
            Class<?> host = Class.forName("aiwnios.runtime.PromptHost");
            Object session = host.getMethod("runSession", GuestEnvironment.class).invoke(null, env);
            Class<?> type = session.getClass();
            int commands = (int) type.getMethod("commands").invoke(session);
            int errors = (int) type.getMethod("errors").invoke(session);
            Object result = type.getMethod("last").invoke(session);
            long answer = result == null ? 0 : (long) result.getClass().getMethod("answer").invoke(result);
            if (window == null
                    && (commands != 2 || errors != 1 || answer != 85
                            || input.received != SMOKE_INPUT.length()))
                throw new AssertionError("Physical keys did not reach the focused terminal");
            System.out.printf("%nboot-terminal %d %d %d %d%n", input.received, commands, errors, answer);
        } catch (Exception failure) {
            if (window == null || !window.closeRequested())
                throw failure;
        } finally {
            finished = true;
        }
    }

    private void post(char key, boolean shortcut) throws Exception {
        if (!env.display().postKey(key, keyboard.keyScan(key, shortcut)))
            throw new IllegalStateException("Desktop keyboard queue is full");
    }

    private int deliver(long scratch, boolean terminal) throws Exception {
        int count = env.display().drainInput(128);
        keyboard.pump();
        count += keyboard.routeKeys(scratch, c -> {
            if (terminal) {
                input.post(c);
                if (window != null)
                    window.terminalEcho(c);
            }
        });
        return count;
    }
}
