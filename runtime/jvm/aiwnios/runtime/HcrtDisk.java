package aiwnios.runtime;

import air.runtime.TaskContext;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.ValueLayout;
import java.nio.charset.StandardCharsets;
import java.util.Objects;
import java.util.function.LongUnaryOperator;

/**
 * JVM adapter for the virtual-drive branches of KMain's disk setup.
 * The guest's normal CBlkDev/CTask records remain authoritative to HolyC;
 * Java supplies mounted directories in place of hardware block devices.
 */
public final class HcrtDisk implements AutoCloseable {
    private static final ValueLayout.OfLong WORD = ValueLayout.JAVA_LONG_UNALIGNED;
    private static final ValueLayout.OfInt INT = ValueLayout.JAVA_INT_UNALIGNED;
    private static final ValueLayout.OfShort SHORT = ValueLayout.JAVA_SHORT_UNALIGNED;
    private static final ValueLayout.OfByte BYTE = ValueLayout.JAVA_BYTE;
    private static final ThreadLocal<HcrtDisk> ACTIVE = new ThreadLocal<>();
    private final GuestHostIO io;
    private final DataHeap heap;
    private final MemorySegment globals;
    private final char boot;
    private final long[] l = new long[30];
    private final long[] drives = new long[26];
    private GuestHostIO.DrivePath home;
    private boolean closed;

    private HcrtDisk(
            GuestEnvironment environment, MemorySegment globals, LongUnaryOperator layout, char boot) {
        this.io = environment.io();
        this.heap = DataHeap.currentOwner();
        this.boot = boot;
        for (int i = 0; i < l.length; i++) {
            l[i] = layout.applyAsLong(i);
            if (l[i] < 0)
                throw new IllegalArgumentException("Invalid guest disk layout " + i);
        }
        if (l[3] < 1 || l[3] > 26 || l[4] != 26 || l[1] > 4096 || l[2] > 4096)
            throw new IllegalArgumentException("Unsupported guest disk ABI");
        this.globals = globals.asSlice(0, l[0]);
    }

    /** The caller must enter the matching environment and guest task before a disk call. */
    public static HcrtDisk enter(
            GuestEnvironment environment, MemorySegment globals, LongUnaryOperator layout, char boot) {
        if (ACTIVE.get() != null)
            throw new IllegalStateException("Nested guest disk scope");
        var disk = new HcrtDisk(Objects.requireNonNull(environment), Objects.requireNonNull(globals),
                Objects.requireNonNull(layout), boot);
        ACTIVE.set(disk);
        return disk;
    }

    private static HcrtDisk active() {
        HcrtDisk disk = ACTIVE.get();
        if (disk == null || DataHeap.currentOwner() != disk.heap)
            throw new IllegalStateException("No matching JVM boot disk scope");
        return disk;
    }

    private MemorySegment task() {
        long self = TaskContext.load(0, 0xf0);
        if (self == 0)
            throw new IllegalStateException("No active HolyC task");
        return heap.allocation(self);
    }

    private static long alloc(long n) {
        long p = DataHeap.calloc(n, 0);
        if (p == 0)
            throw new OutOfMemoryError("HolyC boot drive metadata");
        return p;
    }

    private long string(String value) {
        byte[] bytes = value.getBytes(StandardCharsets.UTF_8);
        long address = alloc(bytes.length + 1L);
        MemorySegment.copy(MemorySegment.ofArray(bytes), 0, heap.allocation(address), 0, bytes.length);
        return address;
    }

    private static boolean virtual(char c) {
        return c >= 'C' && c <= 'L' || c >= 'T' && c <= 'Z';
    }

    /** Boot virtual media only. Guest physical/removable devices are not silently emulated. */
    public static void blkDevsInitAll() {
        HcrtDisk d = active();
        if (d.globals.get(WORD, d.l[5]) != 0 || d.globals.get(WORD, d.l[6]) != 0)
            throw new IllegalStateException("Guest drive tables already initialized");
        var mounts = d.io.bootMounts();
        if (!mounts.containsKey(d.boot) || mounts.size() > d.l[3]
                || mounts.keySet().stream().anyMatch(c -> !virtual(c)))
            throw new IllegalArgumentException("KMain requires mounted virtual-drive letters");

        long devices = alloc(d.l[1] * d.l[3]), records = 0, root = 0;
        try {
            records = alloc(d.l[2] * d.l[4]);
            root = d.string("/");
            var devicesArea = d.heap.allocation(devices);
            var recordsArea = d.heap.allocation(records);
            int next = 0;
            for (int i = 0; i < d.drives.length; i++) {
                long address = records + d.l[2] * i;
                d.globals.set(WORD, d.l[7] + 8L * i, address);
                char letter = (char) ('A' + i);
                Boolean writable = mounts.get(letter);
                if (writable == null)
                    continue;
                d.drives[i] = address;
                var dev = devicesArea.asSlice(d.l[1] * next, d.l[1]);
                var record = recordsArea.asSlice(d.l[2] * i, d.l[2]);
                dev.set(INT, d.l[12], (int) d.l[23]);
                dev.set(INT, d.l[13], (int) d.l[25]);
                dev.set(INT, d.l[14], (int) (d.l[27] | (writable ? 0 : d.l[28])));
                dev.set(BYTE, d.l[15], (byte) letter);
                dev.set(INT, d.l[16], (int) d.l[29]);
                dev.set(WORD, d.l[17], 0xefffffffL);
                record.set(INT, d.l[18], (int) d.l[24])
                ;
                record.set(BYTE, d.l[19], (byte) letter)
                ;
                record.set(SHORT, d.l[20], (short) d.l[26])
                ;
                record.set(WORD, d.l[21], 0xf0000000L)
                ;
                record.set(WORD, d.l[22], dev.address())
                ;
                next++;
            }
            if (!d.io.bootChangeDirectory(new GuestHostIO.DrivePath(d.boot, "/"), false))
                throw new IllegalStateException("Boot drive root is unavailable");
            var task = d.task();
            task.set(WORD, d.l[10], d.drives[d.boot - 'A']);
            long old = task.get(WORD, d.l[11]);
            task.set(WORD, d.l[11], root);
            d.io.rememberBootDirectory(root);
            if (old != 0)
                DataHeap.free(old);
            d.globals.set(BYTE, d.l[8], (byte) d.boot);
            d.globals.set(WORD, d.l[5], devices);
            d.globals.set(WORD, d.l[6], records);
        } catch (RuntimeException | Error failure) {
            for (int i = 0; i < d.drives.length; i++) {
                d.drives[i] = 0;
                d.globals.set(WORD, d.l[7] + 8L * i, 0);
            }
            DataHeap.free(root);
            DataHeap.free(records);
            DataHeap.free(devices);
            throw failure;
        }
    }

    private boolean change(GuestHostIO.DrivePath path, boolean make) {
        long ptr = drives[path.drive() - 'A'];
        if (ptr == 0)
            return false;
        var task = task();
        long old = task.get(WORD, l[11]);
        long newDir = string(path.directory());
        if (!io.bootChangeDirectory(path, make)) {
            DataHeap.free(newDir);
            return false;
        }
        task.set(WORD, l[10], ptr);
        task.set(WORD, l[11], newDir);
        io.rememberBootDirectory(newDir);
        if (old != 0)
            DataHeap.free(old);
        return true;
    }

    public static void dskChg(long letter) {
        HcrtDisk d = active();
        char drv;
        if (letter == ':')
            drv = d.boot;
        else if (letter == '~') {
            if (d.home == null)
                throw new IllegalStateException("Home not set");
            drv = d.home.drive();
        } else if (letter == 0) {
            long curr = d.task().get(WORD, d.l[10]);
            drv = 0;
            for (int i = 0; i < 26; i++)
                if (d.drives[i] != 0 && d.drives[i] == curr)
                    drv = (char) ('A' + i);
        } else {
            if (letter < 'A' || letter > 'z')
                throw new IllegalArgumentException("Invalid drive letter");
            drv = Character.toUpperCase((char) letter);
        }
        if (drv < 'A' || drv > 'Z' || !d.change(new GuestHostIO.DrivePath(drv, "/"), false))
            throw new IllegalArgumentException("No virtual drive " + drv);
    }

    public static void homeSet(long pointer) {
        HcrtDisk d = active();
        if (d.globals.get(WORD, d.l[5]) == 0)
            throw new IllegalStateException("No boot disk yet");
        var location = d.io.bootPath(pointer, "/", d.boot, d.home);
        long prior = d.globals.get(WORD, d.l[9]);
        d.globals.set(WORD, d.l[9], d.string(location.absolute()));
        d.home = location;
        if (prior != 0)
            DataHeap.free(prior);
    }

    public static long cd(long pointer, long make) {
        return active().changePath(pointer, make);
    }

    // Workers enter their own GuestHostIO and TaskContext, not the
    // bootstrap thread's disk scope. The CTask path must survive retirement
    // of the current prompt compiler and its temporary heap.
    long promptCd(long pointer, long make) {
        if (closed || DataHeap.currentOwner() != heap)
            throw new IllegalStateException("Inactive guest disk");
        try (var scope = heap.enterTask(TaskContext.load(0, 0xf0))) {
            return changePath(pointer, make);
        }
    }

    private long changePath(long pointer, long make) {
        try {
            var path = io.cdPath(pointer, boot, home);
            if (path == null)
                return 1;
            return change(path, make != 0) ? 1 : 0;
        } catch (IllegalArgumentException rejected) {
            return 0;
        }
    }

    @Override
    public void close() {
        if (closed)
            return;
        if (ACTIVE.get() != this)
            throw new IllegalStateException("Wrong guest disk scope");
        ACTIVE.remove();
        closed = true;
        // Guest records outlive the boot import scope; the guest heap owns them.
    }
}
