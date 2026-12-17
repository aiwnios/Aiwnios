package aiwnios.runtime;

import java.lang.reflect.Method;

public final class TaskPrefixOracle {
    private static HeapBootstrap heap;
    private static DataHeap data;
    private static DataHeap.TaskBinding binding;

    public static long heapCtrlInit(long control, long task, long kind) {
        long handle = heap.heapCtrlInit(control, task, kind);
        if (kind == 0)
            binding = data.bindTask(task, handle);
        return handle;
    }

    private static long call(Class<?> guest, String name, long... args) throws Exception {
        Class<?>[] types = new Class<?>[args.length];
        Object[] boxed = new Object[args.length];
        for (int i = 0; i < args.length; i++) {
            types[i] = long.class;
            boxed[i] = args[i];
        }
        Method method = guest.getMethod(name, types);
        return (long) method.invoke(null, boxed);
    }

    private static void same(long actual, long expected) {
        if (actual != expected)
            throw new AssertionError(actual + " != " + expected);
    }

    public static void main(String[] args) throws Exception {
        Class<?> guest = Class.forName("KernelTask");
        try (var owner = new DataHeap(32 << 20); var scope = owner.enter(owner.registerHeap())) {
            data = owner;
            long task = DataHeap.calloc(call(guest, "TaskBytes"), 0);
            try (var shim = new HeapBootstrap(owner, task)) {
                heap = shim;
                try {
                    same(call(guest, "TaskInitPrefix", task, 0), task);
                    long dataHandle = call(guest, "DataHandle", task);
                    long codeHandle = call(guest, "CodeHandle", task);
                    if (codeHandle == dataHandle || binding == null)
                        throw new AssertionError("Heap setup");
                    same(shim.descriptor(dataHandle).byteSize(), 1096);
                    same(shim.descriptor(codeHandle).byteSize(), 1096);
                    long want = call(guest, "ExpectedCount");
                    long actual = call(guest, "TaskInspect", task);
                    same(actual, want);
                    same(actual, Long.parseLong(args[0]));
                    System.out.println("Original TaskInit prefix => " + actual + " task/queue/hash checks");
                } finally {
                    if (binding != null)
                        binding.close();
                    binding = null;
                    heap = null;
                }
            }
        } finally {
            data = null;
        }
    }
}
