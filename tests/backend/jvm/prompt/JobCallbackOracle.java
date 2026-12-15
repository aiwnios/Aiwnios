package aiwnios.runtime;

import air.runtime.TaskContext;
import java.io.ByteArrayOutputStream;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.file.Path;
import java.util.List;

import static aiwnios.runtime.HolyCLexHost.method;
import static aiwnios.runtime.LiveDataMemory.Checked;

/** Delay an actual prompt-compiled I64(U8*) body across parser retirement
 * and a scheduler handoff. No native program counter or extra Java thread
 * standing in for a registered HolyC task. */
public final class JobCallbackOracle implements GuestTerminal {
    private static final long FS = 0xf0, GS = 0xf8;
    private static final ValueLayout.OfLong LONG = ValueLayout.JAVA_LONG_UNALIGNED;
    private final DataHeap heap;
    private final GuestEnvironment env;
    private final Class<?> guest = Class.forName("HolyCLoop");
    private final MethodHandle answer = method(guest, "PromptAnswer", long.class, 1);
    private final long master, peer, record, data, waiting, completed;
    private final MethodHandle queueInit, queueInsert, queueRemove;
    private long token, result;
    private int step;
    private GuestJobs.Job job;

    private JobCallbackOracle(DataHeap heap, GuestEnvironment env, long parent, long child) throws Throwable {
        this.heap = heap;
        this.env = env;
        long bytes = (long) answer.invokeExact(0L);
        master = DataHeap.calloc(bytes, 0);
        peer = DataHeap.calloc(bytes, 0);
        heap.allocation(master).set(LONG, 40, parent);
        heap.allocation(peer).set(LONG, 40, child);
        long ctrl = DataHeap.calloc(KernelTypes.recordBytes("CJobCtrl"), 0);
        waiting = ctrl + KernelTypes.memberOffset("CJobCtrl", "next_waiting");
        completed = ctrl + KernelTypes.memberOffset("CJobCtrl", "next_done");
        queueInit = stockQueue("QueInit", 1);
        queueInsert = stockQueue("QueIns", 2);
        queueRemove = stockQueue("QueRem", 1);
        queueInit.invokeExact(waiting);
        queueInit.invokeExact(completed);
        record
        = DataHeap.calloc(KernelTypes.recordBytes("CJob"), 0);
        data = DataHeap.calloc(8, parent);
        heap.allocation(data).set(ValueLayout.JAVA_BYTE, 1, (byte) 40);
    }

    private static MethodHandle stockQueue(String name, int arity) throws Exception {
        try (var in = JobCallbackOracle.class.getResourceAsStream("/hcrt-kernel.tsv")) {
            if (in == null)
                throw new AssertionError("Missing projected HCRT manifest");
            for (String line :
                    new String(in.readAllBytes(), java.nio.charset.StandardCharsets.US_ASCII).split("\\R")) {
                var fields = line.split("\t");
                if (fields.length == 3 && fields[0].equals(name))
                    return method(Class.forName(fields[1]), name, void.class, arity);
            }
        }
        throw new AssertionError("Missing stock queue body " + name);
    }

    private MethodHandle entry(String name) throws ReflectiveOperationException {
        return MethodHandles.lookup()
                .findVirtual(getClass(), name, MethodType.methodType(void.class, long.class))
                .bindTo(this);
    }

    private void run(long ignored) throws Throwable {
        try (var io = env.enter(env.io().newTask(heap, 'T'))) {
            method(guest, "PromptTestQueue", void.class, 0).invokeExact();
            var session = PromptHost.runSession(env, this);
            if (session.errors() != 0 || step != 4 || result != 42)
                throw new AssertionError("Session: " + session + " step=" + step);
        }
    }

    private void work(long argument) throws Throwable {
        long self = TaskContext.load(0, FS);
        if (self != peer)
            throw new AssertionError("Wrong task");
        long next = heap.viewTail(waiting).get(LONG, 0);
        if (next != record)
            throw new AssertionError("Not the queued CJob");
        queueRemove.invokeExact(next);
        var cell = heap.viewBase(next);
        result = job.invoke(self, cell.get(LONG, KernelTypes.memberOffset("CJob", "addr")), argument);
        cell.set(LONG, KernelTypes.memberOffset("CJob", "res"), result);
        queueInsert.invokeExact(next, completed);
        rejected(() -> job.invoke(self, token, argument));
    }

    private static void rejected(Runnable op) {
        try {
            op.run();
        } catch (IllegalArgumentException | IllegalStateException expected) {
            return;
        }
        throw new AssertionError("Invalid job accepted");
    }

    private long line(String text) {
        long p = DataHeap.calloc(text.length() + 1L, 0);
        heap.allocation(p).setString(0, text);
        return p;
    }

    @Override
    public long read(long message, long fallback, long flags) throws Throwable {
        switch (step++) {
            case 0:
                return line("I64 DataJob(U8 *p){*p=*p+2;return *p;}");
            case 1:
                return line("&DataJob;");
            case 2: {
                token = (long) answer.invokeExact(1L);
                long arg = data + 1;
                String key = KernelTypes.jobAbi();
                var cell = heap.viewBase(record);
                cell.set(LONG, KernelTypes.memberOffset("CJob", "addr"), token);
                long argOffset = KernelTypes.memberOffset("CJob", "fun_arg");
                cell.set(LONG, argOffset, arg);
                try (var scope = new Checked.Scope(new long[] {1}, new Object[] {arg})) {
                    rejected(() -> PromptHost.queueJob(cell));
                    rejected(() -> PromptHost.imageCallback(token, "callback_7_7"));
                    scope.bindCallback(token, key, PromptHost.imageCallback(token, key));
                    rejected(() -> PromptHost.queueJob(cell)); // wrong job type
                    cell.set(LONG, KernelTypes.memberOffset("CJob", "job_code"),
                            KernelTypes.integerLiteral("JOBT_CALL"));
                    cell.set(LONG, argOffset, data);
                    rejected(() -> PromptHost.queueJob(cell)); // precedes the payload grant
                    long parserLocal = DataHeap.calloc(8, 0);
                    cell.set(LONG, argOffset, parserLocal);
                    try (var inner = new Checked.Scope(new long[] {1}, new Object[] {parserLocal})) {
                        inner.bindCallback(token, key, PromptHost.imageCallback(token, key));
                        rejected(() -> PromptHost.queueJob(cell));
                    }
                    DataHeap.free(parserLocal);
                    cell.set(LONG, argOffset, arg);
                    job = PromptHost.queueJob(cell);
                    queueInsert.invokeExact(record, waiting);
                }
                rejected(() -> Checked.invokeCallback(token, key, new long[] {arg}));
                rejected(() -> DataHeap.free(data));
                rejected(() -> DataHeap.free(record));
                GuestScheduler.spawn(new GuestScheduler.Entry(peer, entry("work"), arg), job);
                rejected(() -> job.invoke(master, token, arg));
                return line("6*7;");
            }
            case 3: {
                if (result != 0)
                    throw new AssertionError("Expected queued work");
                GuestScheduler.yieldTask();
                if (result != 42 || heap.allocation(data).get(ValueLayout.JAVA_BYTE, 1) != 42)
                    throw new AssertionError("Wrong deferred result " + result);
                if (heap.viewTail(completed).get(LONG, 0) != record
                        || heap.viewBase(record).get(LONG, KernelTypes.memberOffset("CJob", "res")) != 42)
                    throw new AssertionError("Missing completion result");
                queueRemove.invokeExact(record);
                DataHeap.free(record);
                DataHeap.free(data);
                return 0;
            }
            default:
                throw new AssertionError("Extra terminal input");
        }
    }

    @Override
    public void write(long string) {
    }

    @Override
    public long unlock(long document) {
        return 0;
    }

    public static void main(String[] args) throws Throwable {
        try (var heap = DataHeap.shared(64L << 20); var boot = heap.enter(heap.registerHeap());
                var env = new GuestEnvironment(heap, new ByteArrayOutputStream(), 16)) {
            env.io().mount('T', Path.of(".").toRealPath(), false);
            long parent = heap.registerHeap(), child = heap.registerHeap();
            var test = new JobCallbackOracle(heap, env, parent, child);
            try (var first = heap.bindTask(test.master, parent);
                    var second = heap.bindTask(test.peer, child)) {
                GuestScheduler.run(heap, FS, GS, 1,
                        List.of(new GuestScheduler.Entry(test.master, test.entry("run"), 0)));
            }
            heap.retireHeap(parent);
            heap.retireHeap(child);
        }
        System.out.println(
                "Live HolyC job callback survived its checked scope and compiler heap; peer received 42.");
    }
}
