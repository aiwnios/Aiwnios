import air.runtime.NativeMemory;
import java.nio.file.Files;
import java.nio.file.Path;

class TaskQueueOracle {
    private static final long CANARY = 0xadadadadadadadadL;
    private static final int STRIDE = 32, NODES = 4;

    private static String snapshot(long mem, int phase) {
        StringBuilder rows = new StringBuilder();
        for (int i = 0; i < NODES; ++i) {
            long base = mem + i * STRIDE;
            if (NativeMemory.load(base, 8) != CANARY || NativeMemory.load(base + 24, 8) != CANARY)
                throw new AssertionError("Queue body wrote beyond node " + i);
            int next = position(mem, NativeMemory.load(base + 8, 8));
            int last = position(mem, NativeMemory.load(base + 16, 8));
            rows.append("task-queue " + phase + " " + i + " " + next + " " + last + "\n");
        }
        return rows.toString();
    }

    private static int position(long base, long pointer) {
        if (pointer == 0)
            return -1;
        long offset = pointer - base - 8;
        if (offset < 0 || offset >= STRIDE * NODES || offset % STRIDE != 0)
            throw new AssertionError("Unbound queue link");
        return (int) (offset / STRIDE);
    }

    public static void main(String[] args) throws Exception {
        String expected = Files.readString(Path.of(args[0]));
        StringBuilder rows = new StringBuilder();
        long mem = NativeMemory.allocate(STRIDE * NODES);
        try {
            for (int i = 0; i < NODES; ++i) {
                long base = mem + i * STRIDE;
                NativeMemory.store(base, CANARY, 8);
                NativeMemory.store(base + 8, 0, 8);
                NativeMemory.store(base + 16, 0, 8);
                NativeMemory.store(base + 24, CANARY, 8);
            }
            long h = mem + 8, a = mem + 40, b = mem + 72, c = mem + 104;
            KernelQueue.QueInit(h);
            if (NativeMemory.load(h, 8) != h || NativeMemory.load(h + 8, 8) != h)
                throw new AssertionError("Original QueInit did not build a self-linked sentinel");
            rows.append(snapshot(mem, 0));
            KernelQueue.QueIns(a, h);
            rows.append(snapshot(mem, 1));
            KernelQueue.QueInsRev(b, h);
            rows.append(snapshot(mem, 2));
            KernelQueue.QueIns(c, h);
            rows.append(snapshot(mem, 3));
            KernelQueue.QueRem(c);
            rows.append(snapshot(mem, 4));
            KernelQueue.QueRem(a);
            rows.append(snapshot(mem, 5));
            KernelQueue.QueRem(b);
            rows.append(snapshot(mem, 6));
            if (NativeMemory.load(h, 8) != h || NativeMemory.load(h + 8, 8) != h)
                throw new AssertionError("Queue should be empty");
        } finally {
            NativeMemory.free(mem);
        }
        if (!expected.equals(rows.toString()))
            throw new AssertionError("AIR JVM queue links differ from native HolyC:\n" + rows);
        System.out.println(
                "Original queue functions: 28 JVM/native snapshots match; 56 guarded boundaries intact");
    }
}
