package aiwnios.runtime;

import air.runtime.TaskContext;
import air.runtime.NativeCalls;
import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import java.util.Map;

/** Compile source inside one live managed task and invoke it from another. */
public final class LiveCompilerTaskOracle {
    private static final long FS = 0xf0, GS = 0xf8, CPU = 0x456789;
    private static final MethodType ENTRY = MethodType.methodType(void.class, long.class);
    private static final BufferedReader INPUT =
            new BufferedReader(new InputStreamReader(System.in, StandardCharsets.UTF_8));
    private static ProgramLinker program;
    private static ProgramLinker.Publication imports;
    private static volatile ProgramLinker.Publication linked;

    private static void same(long got, long want) {
        if (got != want)
            throw new AssertionError(got + " != " + want);
    }

    private static void task(long self) {
        same(TaskContext.load(0, FS), self);
        same(TaskContext.load(1, GS), CPU);
    }

    public static void compiler(long self) throws Throwable {
        task(self);
        DataHeap outer = DataHeap.currentOwner();
        System.out.println("jvm-task-compiler-ready");
        System.out.flush();
        String file = INPUT.readLine();
        if (file == null)
            throw new IllegalArgumentException("Expected a fresh .HC file");
        linked = LoopHost.compile(Files.readAllBytes(Path.of(file))).publish(program, "live.NumberTools");
        if (DataHeap.currentOwner() != outer)
            throw new AssertionError("Compilation did not restore the task data heap scope");
        task(self);
        GuestScheduler.yieldTask();
        task(self);
        same(invoke("ScoredGcd", 84, 30, 7), 43);
    }

    private static long invoke(String name, long... values) {
        return imports.invokeImport(name, values);
    }

    public static void worker(long self) throws Throwable {
        task(self);
        same(invoke("Gcd", 84, 30), 6);
        same(invoke("WeightedSum", 5, 2), 20);
        same(invoke("RecursiveCount", 5), 6);
        same(invoke("WindowSize"), 64);
        task(self);
    }

    public static void main(String[] args) throws Throwable {
        try (var heap = DataHeap.shared(1L << 20); var namespace = new ProgramLinker()) {
            program = namespace;
            imports = program.publish(new ProgramLinker.Definition("peer", Map.of(),
                    Map.of("ScoredGcd",
                            new ProgramLinker.Import("ScoredGcd", new ProgramLinker.CallType("JJJ:J"), true),
                            "Gcd", new ProgramLinker.Import("Gcd", new ProgramLinker.CallType("JJ:J"), true),
                            "WeightedSum",
                            new ProgramLinker.Import("WeightedSum", new ProgramLinker.CallType("JJ:J"), true),
                            "RecursiveCount",
                            new ProgramLinker.Import(
                                    "RecursiveCount", new ProgramLinker.CallType("J:J"), true),
                            "WindowSize",
                            new ProgramLinker.Import("WindowSize", new ProgramLinker.CallType(":J"), true))));
            if (imports.importToken("Gcd").isPresent())
                throw new AssertionError("Deferred import was linked before source compilation");
            long owner = heap.registerHeap();
            long a, b;
            try (var scope = heap.enter(owner)) {
                a = DataHeap.calloc(64, 0);
                b = DataHeap.calloc(64, 0);
                heap.allocation(a).set(ValueLayout.JAVA_LONG, 40, owner);
                heap.allocation(b).set(ValueLayout.JAVA_LONG, 40, owner);
            }
            try (var bindA = heap.bindTask(a, owner); var bindB = heap.bindTask(b, owner)) {
                var lookup = MethodHandles.lookup();
                var compiler = lookup.findStatic(LiveCompilerTaskOracle.class, "compiler", ENTRY);
                var worker = lookup.findStatic(LiveCompilerTaskOracle.class, "worker", ENTRY);
                try {
                    GuestScheduler.run(heap, FS, GS, CPU,
                            List.of(new GuestScheduler.Entry(a, compiler, a),
                                    new GuestScheduler.Entry(b, worker, b)));
                    long token = imports.importToken("Gcd").orElseThrow();
                    same(token, linked.exportToken("Gcd"));
                    linked.close();
                    if (imports.importToken("Gcd").isPresent())
                        throw new AssertionError("Retired module left a bound import");
                    try {
                        NativeCalls.invokeManaged(token, new long[] {12, 8}, "JJ:J");
                        throw new AssertionError("Closed module remained callable");
                    } catch (IllegalArgumentException expected) {
                    }
                } finally {
                    if (linked != null)
                        linked.close();
                }
            }
            try (var scope = heap.enter(owner)) {
                DataHeap.free(a);
                DataHeap.free(b);
            }
        }
        System.out.println(
                "Fresh HolyC compiled in a managed task and invoked in its peer; Fs/Gs/heap restored.");
    }
}
