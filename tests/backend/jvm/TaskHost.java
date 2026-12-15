package aiwnios.runtime;

import air.runtime.TaskContext;
import java.lang.foreign.Arena;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.lang.reflect.Method;

/** Host for the standalone TaskInit oracle, not the Aiwnios process bootstrap. */
public final class TaskHost {
    private static Class<?> guest;
    private static long[] layout;
    private static HeapBootstrap heap;
    private static DataHeap data;
    private static DataHeap.TaskBinding binding;
    private static MemorySegment text, blkdev, counts;
    private static final long JIFFIES = 0xaabb998812345678L, INITIAL_SEED = 0x456789fe13L;
    private static final ValueLayout.OfLong LONG = ValueLayout.JAVA_LONG_UNALIGNED;

    public static long heapCtrlInit(long control, long task, long kind) {
        long handle = heap.heapCtrlInit(control, task, kind);
        if (kind == 0)
            binding = data.bindTask(task, handle);
        return handle;
    }

    public static long text() {
        return text.address();
    }

    public static long blkdev() {
        return blkdev.address();
    }

    public static long counts() {
        return counts.address();
    }

    public static long driveTextAttr(long letter) {
        if (letter != ':')
            throw new AssertionError("Unexpected drive query");
        int c = Character.toUpperCase(blkdev.get(ValueLayout.JAVA_BYTE, layout[5]));
        if (c < 'A' || c > 'Z')
            return 15;
        int bg = c <= 'B' ? 11 : c <= 'L' ? 2 : c <= 'P' ? 10 : c <= 'S' ? 12 : 2;
        return bg * 16 + new int[] {0, 1, 4}[c % 3];
    }

    private static Method method(String name, int argc) throws Exception {
        Class<?>[] types = new Class<?>[argc];
        java.util.Arrays.fill(types, long.class);
        return guest.getMethod(name, types);
    }

    private static void same(long x, long y) {
        if (x != y)
            throw new AssertionError(x + " != " + y);
    }

    private static void one(int branch) throws Exception {
        try (var a = Arena.ofConfined(); var d = new DataHeap(64 << 20);
                var route = d.enter(d.registerHeap()); var strings = GuestStrings.enter(d);
                var module = strings.registerModule(guest)) {
            data = d;
            long addr = DataHeap.calloc(layout[0], 0);
            long previous = DataHeap.calloc(layout[0], 0);
            MemorySegment task = d.allocation(addr);
            MemorySegment fs = d.allocation(previous);
            text = a.allocate(layout[1], 16);
            blkdev = a.allocate(layout[2], 16);
            counts = a.allocate(layout[18], 16);
            counts.set(LONG, layout[19], JIFFIES);
            char boot = "ADS".charAt(branch);
            text.set(LONG, layout[3], 84 + branch);
            text.set(LONG, layout[4], 29 + branch);
            blkdev.set(ValueLayout.JAVA_BYTE, layout[5], (byte) boot);
            task.set(ValueLayout.JAVA_INT, layout[7], (1 << (int) layout[17]) | 32);
            task.set(LONG, layout[6], INITIAL_SEED);
            MemorySegment string = a.allocateFrom(branch == 1 ? "/Prior" : "D:/Configured");
            long drive = a.allocate(8, 8).address();
            if (branch == 1) {
                fs.set(LONG, layout[12], string.address());
                fs.set(LONG, layout[13], drive);
            } else if (branch == 2) {
                blkdev.set(LONG, layout[14], string.address());
                blkdev.set(LONG, layout[15] + 8 * ('D' - 'A'), drive);
            }
            long request = branch == 1 ? 8192 : 0;
            try (var stringOwner = strings.registerSource(string); var shim = new HeapBootstrap(d, addr);
                    var tls = TaskContext.enter(240, previous, 0, 0)) {
                heap = shim;
                same((long) method("TaskInit", 2).invoke(null, addr, request), addr);
                long checks = (long) method("TaskInspect", 1).invoke(null, addr);
                long expected = (long) method("ExpectedCount", 0).invoke(null);
                same(checks, expected);
                same(DataHeap.msize(task.get(LONG, layout[8])), request == 0 ? layout[16] : request);
                same(task.get(ValueLayout.JAVA_BYTE, layout[9]) & 255, driveTextAttr(':'));
                same(task.get(LONG, layout[10]), 82 + branch);
                same(task.get(LONG, layout[11]), 27 + branch);
                same(task.get(ValueLayout.JAVA_INT, layout[7]), 32);
                same(task.get(LONG, layout[6]), INITIAL_SEED ^ JIFFIES);
                same(task.get(LONG, layout[13]), branch == 0 ? 0 : drive);
                String actual = d.allocation(task.get(LONG, layout[12])).getString(0);
                String want = switch (branch) {
                    case 0 -> "/Home";
                    case 1 -> "/Prior";
                    default -> "/Configured";
                };
                if (!actual.equals(want))
                    throw new AssertionError(actual + " != " + want);
                System.out.printf("task-full %d 1 %d %d %d %d %d %d %d %s%n", branch, checks, expected,
                        DataHeap.msize(task.get(LONG, layout[8])), task.get(LONG, layout[10]),
                        task.get(LONG, layout[11]), task.get(ValueLayout.JAVA_BYTE, layout[9]) & 255,
                        task.get(ValueLayout.JAVA_INT, layout[7]), actual);
            } finally {
                if (binding != null)
                    binding.close();
                binding = null;
                heap = null;
                text = null;
                blkdev = null;
                counts = null;
                data = null;
            }
        }
    }

    public static void main(String[] args) throws Exception {
        guest = Class.forName("KernelTaskHarness");
        layout = new long[20];
        for (int i = 0; i < layout.length; i++)
            layout[i] = (long) method("Layout", 1).invoke(null, (long) i);
        for (int branch = 0; branch < 3; branch++)
            one(branch);
    }
}
