import air.runtime.NativeCalls;
import air.runtime.NativeMemory;
import air.runtime.TaskContext;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.util.Arrays;

class HcrtManagedStartup {
    static int calls;

    // The source declaration is U0. This historical indirect AIR call has a
    // long carrier, whose result the IET_MAIN loader discards unconditionally.
    static long setGs(long pointer) {
        ++calls;
        TaskContext.setGs(pointer);
        return 0;
    }

    interface Tail {
        void run(long cpu, long counts) throws Exception;
    }

    public static void main(String[] args) throws Exception {
        run(args, (cpu, counts) -> {});
    }

    static void run(String[] args, Tail tail) throws Exception {
        calls = 0;
        if (args.length != 12)
            throw new IllegalArgumentException("Need 12 startup entries");
        String[] storeClasses = Arrays.copyOf(args, 11);
        long oldFs = 19, oldGs = 23; // test markers, never dereferenced
        long fsSlot = 0xf0, gsSlot = 0xf8; // native x86-64 Linux AIR binding keys
        try (var scope = TaskContext.enter(fsSlot, oldFs, gsSlot, oldGs)) {
            HcrtStartupPrefix.run(storeClasses, counts -> {
                // In the actual image cpu_structs is a zeroed 64-element CCPU array.
                long cpu = NativeMemory.allocate(64L * 272);
                try {
                    for (int i = 0; i < 64 * 272; i += 8)
                        NativeMemory.store(cpu + i, 0, 8);
                    long cells = NativeMemory.allocate(16);
                    var handle = MethodHandles.lookup().findStatic(
                            HcrtManagedStartup.class, "setGs", MethodType.methodType(long.class, long.class));
                    try (var managed = NativeCalls.registerManaged(handle, "J:J")) {
                        NativeMemory.store(cells, managed.handle(), 8);
                        NativeMemory.store(cells + 8, cpu, 8);
                        Class.forName(args[11])
                                .getMethod("run", long.class, long.class)
                                .invoke(null, cells, cells + 8);
                        if (calls != 1 || TaskContext.load(1, gsSlot) != cpu
                                || TaskContext.load(0, fsSlot) != oldFs)
                            throw new AssertionError("SetGs did not bind CCPU[0] exactly once");
                        tail.run(cpu, counts);
                    } finally {
                        NativeMemory.free(cells);
                    }
                } finally {
                    TaskContext.setGs(oldGs);
                    NativeMemory.free(cpu);
                }
            });
        }
        System.out.println("JVM HCRT initializers: 12/12; SetGs installed CCPU[0] in scoped task context");
    }
}
