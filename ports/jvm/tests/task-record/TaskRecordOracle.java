import aiwnios.runtime.HcrtTaskRuntime;
import air.runtime.NativeMemory;
import java.lang.reflect.Method;

class TaskRecordOracle {
    private static final long CANARY = 0x7d7d7d7d7d7d7d7dL;

    public static void main(String[] args) throws Exception {
        Method run = Class.forName(args[0]).getMethod("run", long.class);
        if (run.getReturnType() != void.class)
            throw new AssertionError("IET_MAIN must not expose the TaskInit return");
        long region = NativeMemory.allocate(88);
        try {
            for (int i = 0; i < 88; i += 8)
                NativeMemory.store(region + i, CANARY, 8);
            long field = region + 8, field2 = region + 24;
            long cell = region + 40, task = region + 56, task2 = region + 72;
            NativeMemory.store(field, task, 8);
            NativeMemory.store(field2, task2, 8);
            NativeMemory.store(cell, field, 8);
            run.invoke(null, cell);
            check(region, task, task2, field, 1, task);
            // Change the guest global, then the host relocation cell itself:
            // a linker that freezes either load cannot pass all three runs.
            NativeMemory.store(field, task2, 8);
            run.invoke(null, cell);
            check(region, task2, task2, field, 2, task2);
            NativeMemory.store(field, task, 8);
            NativeMemory.store(cell, field2, 8);
            run.invoke(null, cell);
            check(region, task, task2, field2, 3, task2);
        } finally {
            NativeMemory.free(region);
        }
        System.out.println(
                "HCRT record 615: 3 JVM invocations preserved both loads and stack=0; test recorder only.");
    }

    private static void check(long region, long p1, long p2, long cell, int calls, long expectedTask) {
        if (HcrtTaskRuntime.calls != calls || HcrtTaskRuntime.task != expectedTask
                || HcrtTaskRuntime.stackSize != 0)
            throw new AssertionError("TaskInit import did not receive the live adam_task and stack=0");
        for (int i = 0; i < 88; i += 8) {
            long expected = i == 8 ? p1 : i == 24 ? p2 : i == 40 ? cell : CANARY;
            if (NativeMemory.load(region + i, 8) != expected)
                throw new AssertionError("Invocation changed original address cells or canary " + i);
        }
    }
}
