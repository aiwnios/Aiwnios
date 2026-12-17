import aiwnios.runtime.GuestEnvironment;
import aiwnios.runtime.HcrtKernel;
import aiwnios.runtime.HcrtGraphics;
import aiwnios.runtime.HcrtDolDoc;
import aiwnios.runtime.HcrtTerminal;
import aiwnios.runtime.HcrtTaskRuntime;
import aiwnios.runtime.HcrtKeyboard;
import aiwnios.runtime.HcrtMouse;
import aiwnios.runtime.HcrtCompilerStartup;
import aiwnios.runtime.HcrtSecondScheduler;
import aiwnios.runtime.ProgramLinker;
import air.runtime.NativeMemory;
import air.runtime.StaticData;
import air.runtime.TaskContext;
import java.lang.foreign.Arena;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.Map;

class HcrtStaticStartup {
    private static final long CANARY = 0x7d7d7d7d7d7d7d7dL;
    private static final long FS = 0xf0, GS = 0xf8;
    private static int setFsCalls;

    static long setFs(long task) {
        ++setFsCalls;
        TaskContext.setFs(task);
        return 0; // the original HolyC U0 return is ignored
    }

    private static void runPrompt(GuestEnvironment environment) throws Exception {
        var host = Class.forName("aiwnios.runtime.PromptHost");
        Object session = host.getMethod("runSession", GuestEnvironment.class).invoke(null, environment);
        Object result = session.getClass().getMethod("last").invoke(session);
        if (result != null)
            System.out.printf(
                    "%nboot-prompt %d%n", (long) result.getClass().getMethod("answer").invoke(result));
    }

    private static void setTask(StaticData data, long bootCell, String assign, String set, long counts,
            String taskRecord, boolean secondTask, String liveLib, String liveBoot,
            HcrtLiteralStartup.Tail rest, java.util.function.Supplier<HcrtLiteralStartup.LiveStorage> storage,
            HcrtLiteralStartup.Tail afterCompiler, HcrtLiteralStartup.Tail afterKeyboard,
            HcrtLiteralStartup.Tail afterMouse) throws Exception {
        long bootField = NativeMemory.load(bootCell, 8);
        long task = NativeMemory.load(bootField, 8); // actual earlier CAlloc result
        long adam = data.zeroed(24, 8);
        NativeMemory.store(adam, CANARY, 8);
        NativeMemory.store(adam + 16, CANARY, 8);
        long adamCell = data.cell(adam + 8);
        long oldFs = TaskContext.load(0, FS), oldGs = TaskContext.load(1, GS);
        Class.forName(assign).getMethod("run", long.class, long.class).invoke(null, adamCell, bootCell);
        if (task == 0 || NativeMemory.load(adam + 8, 8) != task || NativeMemory.load(adam, 8) != CANARY
                || NativeMemory.load(adam + 16, 8) != CANARY || NativeMemory.load(bootField, 8) != task
                || TaskContext.load(0, FS) != oldFs)
            throw new AssertionError("adam_task did not receive the live boot task");
        var setter = MethodHandles.lookup().findStatic(
                HcrtStaticStartup.class, "setFs", MethodType.methodType(long.class, long.class));
        var setFsType = new ProgramLinker.CallType("J:J");
        try (var program = new ProgramLinker();
                var platform = program.publish(new ProgramLinker.Definition("hcrt.platform",
                        Map.of("SetFs", new ProgramLinker.Code(setter, setFsType)), Map.of()));
                var boot = program.publish(new ProgramLinker.Definition("hcrt.boot", Map.of(),
                        Map.of("setFs", new ProgramLinker.Import("SetFs", setFsType, false))))) {
            long callbackCell = data.cell(boot.importToken("setFs").orElseThrow());
            Class.forName(set).getMethod("run", long.class, long.class).invoke(null, callbackCell, adamCell);
            if (setFsCalls != 1 || TaskContext.load(0, FS) != task || TaskContext.load(1, GS) != oldGs
                    || NativeMemory.load(adam + 8, 8) != task || NativeMemory.load(bootField, 8) != task)
                throw new AssertionError("Error binding adam_task as the current Fs");
            if (taskRecord != null) {
                try (var runtime = HcrtTaskRuntime.enter(task, counts, Class.forName("HcrtCompiledTask"))) {
                    Class.forName(taskRecord).getMethod("run", long.class).invoke(null, adamCell);
                    runtime.verify();
                    if (TaskContext.load(0, FS) != task || NativeMemory.load(adam + 8, 8) != task)
                        throw new AssertionError("TaskInit did not preserve the boot task binding");
                    rest.run();
                    String compiler = System.getProperty("hcrt.compilerRecords");
                    HcrtLiteralStartup.LiveStorage globals = compiler == null ? null : storage.get();
                    try (var adamHeap = compiler == null ? null : runtime.enterAdamHeap();
                            var startup = compiler == null
                                    ? null
                                    : new HcrtCompilerStartup(Class.forName("HcrtCompiledDefines"), task,
                                              adam + 8, bootField, runtime.stringScope(), globals.addresses(),
                                              globals.sizes(), globals.blobs())) {
                        if (startup != null)
                            startup.verify(compiler.split(","));
                        afterCompiler.run();
                        String keyRecord = System.getProperty("hcrt.keyboardRecord");
                        boolean kmain = Boolean.getBoolean("hcrt.kmain");
                        String terminal = System.getProperty("hcrt.terminal");
                        var desktopInput = terminal == null ? null : new HcrtTerminal.FocusedInput();
                        var desktopConsole = terminal == null ? null : new HcrtTerminal.Console();
                        try (var environment = kmain
                                        ? new GuestEnvironment(runtime.data(),
                                                  desktopInput == null ? System.in : desktopInput,
                                                  desktopConsole == null ? System.out : desktopConsole, 4096,
                                                  registryFile())
                                        : null;
                                var legacyDisplay =
                                        keyRecord == null || kmain ? null : runtime.createDisplay();
                                var displayScope = legacyDisplay == null ? null : legacyDisplay.enter()) {
                            var display = environment == null ? legacyDisplay : environment.display();
                            if (environment != null)
                                environment.io().mount('T', HcrtDolDoc.bootDriveRoot(), false);
                            var adamIo = environment == null ? null
                                                             : environment.io().newTask(runtime.data(), 'T');
                            try (var environmentScope =
                                            environment == null ? null : environment.enter(adamIo);
                                    var keyboard = keyRecord == null
                                            ? null
                                            : new HcrtKeyboard(task, counts, globals.addresses(), display)) {
                                if (keyboard != null)
                                    keyboard.install(keyRecord);
                                afterKeyboard.run();
                                String mouseRecord = System.getProperty("hcrt.mouseRecord");
                                try (var mouse = mouseRecord == null
                                                ? null
                                                : new HcrtMouse(globals.address("ms_mtx"), display)) {
                                    if (mouse != null)
                                        mouse.install(mouseRecord);
                                    afterMouse.run();
                                    HcrtKernel.AfterKernel verifyInput = () -> {
                                        if (keyboard != null)
                                            keyboard.exercise();
                                        if (mouse != null)
                                            mouse.exercise();
                                        if (environment != null && keyboard != null)
                                            keyboard.verifyFontShortcut();
                                        if (Boolean.getBoolean("hcrt.graphics"))
                                            HcrtGraphics.run(
                                                    runtime, startup, environment, adamIo, keyboard, mouse);
                                        if (desktopInput != null)
                                            HcrtTerminal.run(runtime, environment, adamIo, keyboard, mouse,
                                                    desktopInput, desktopConsole, terminal.equals("desktop"));
                                        else if (environment != null && Boolean.getBoolean("hcrt.prompt"))
                                            runPrompt(environment);
                                    };
                                    if (environment != null)
                                        HcrtKernel.run(runtime, startup, environment, globals.addresses(),
                                                verifyInput);
                                    else
                                        verifyInput.run();
                                }
                            }
                        }
                        if (secondTask) {
                            long nonce = System.nanoTime() & 0x7fff_ffffL;
                            MethodHandle live = null;
                            if (liveLib != null) {
                                Class<?> liveCompiler = Class.forName("HcrtLiveCompiler");
                                live = (MethodHandle) liveCompiler
                                               .getMethod("compile", String.class, String.class, long.class)
                                               .invoke(null, liveLib, liveBoot, nonce);
                            }
                            HcrtSecondScheduler.verify(runtime, live, nonce);
                        }
                    }
                }
            } else {
                rest.run();
                afterCompiler.run();
                afterKeyboard.run();
                afterMouse.run();
            }
        } finally {
            // Restore the old binding before freeing the task.
            TaskContext.setFs(oldFs);
        }
    }

    private static Path registryFile() {
        String explicit = System.getProperty("hcrt.registryFile");
        if (explicit != null)
            return explicit.isBlank() ? null : Path.of(explicit);
        if (!Boolean.getBoolean("hcrt.graphicsShell") || Boolean.getBoolean("hcrt.graphicsShellVerify"))
            return null;
        String state = System.getenv("XDG_STATE_HOME");
        Path root = state == null || state.isBlank() ? null : Path.of(state);
        if (root == null || !root.isAbsolute())
            root = Path.of(System.getProperty("user.home"), ".local", "state");
        return root.resolve("aiwnios-jvm").resolve("registry.bin");
    }

    public static void main(String[] args) throws Exception {
        if (args.length != 17 && args.length != 18 && args.length != 19 && args.length != 21)
            throw new IllegalArgumentException(
                    "Need 14 startup entries, static manifest and 2–3 task records");
        String taskRecord = args.length >= 18 ? args[17] : null;
        boolean secondTask = args.length >= 19 && args[18].equals("second-task");
        if (args.length >= 19 && !secondTask)
            throw new IllegalArgumentException("Invalid scheduler mode");
        String liveLib = args.length == 21 ? args[19] : null;
        String liveBoot = args.length == 21 ? args[20] : null;
        Path manifest = Path.of(args[14]);
        try (var data = new StaticData(1 << 20); var blobs = Arena.ofConfined()) {
            HcrtHeapStartup.run(Arrays.copyOf(args, 14),
                    secondTask || System.getProperty("hcrt.terminal") != null
                            || Boolean.getBoolean("hcrt.graphics"),
                    (bootCell, counts)
                            -> HcrtLiteralStartup.runTables(manifest,
                                    bytes
                                    -> blobs.allocateFrom(java.lang.foreign.ValueLayout.JAVA_BYTE, bytes),
                                    (rest, storage, afterCompiler, afterKeyboard, afterMouse)
                                            -> setTask(data, bootCell, args[15], args[16], counts, taskRecord,
                                                    secondTask, liveLib, liveBoot, rest, storage,
                                                    afterCompiler, afterKeyboard, afterMouse)));
        }
        String compilerRecords = System.getProperty("hcrt.compilerRecords");
        HcrtLiteralStartup.report(manifest,
                (taskRecord == null ? 2 : 3)
                        + (compilerRecords == null ? 0 : compilerRecords.split(",").length)
                        + (System.getProperty("hcrt.keyboardRecord") == null ? 0 : 1)
                        + (System.getProperty("hcrt.mouseRecord") == null ? 0 : 1));
    }
}
