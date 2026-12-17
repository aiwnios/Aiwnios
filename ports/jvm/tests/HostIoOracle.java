package aiwnios.runtime;

import java.io.ByteArrayOutputStream;
import java.lang.foreign.ValueLayout;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.charset.StandardCharsets;
import java.time.Clock;
import java.time.Instant;
import java.time.ZoneOffset;
import java.util.concurrent.atomic.AtomicLong;

public final class HostIoOracle {
    private static void equal(Object value, Object expected) {
        if (!value.equals(expected))
            throw new AssertionError(value + " != " + expected);
    }

    private static void reject(Runnable call) {
        try {
            call.run();
            throw new AssertionError("Unexpected successful access");
        } catch (IllegalArgumentException | IllegalStateException | IndexOutOfBoundsException expected) {
        }
    }

    private static long text(DataHeap heap, String value) {
        byte[] source = value.getBytes(StandardCharsets.UTF_8);
        long address = DataHeap.calloc(source.length + 1, 0);
        java.lang.foreign.MemorySegment.copy(
                source, 0, heap.allocation(address), ValueLayout.JAVA_BYTE, 0, source.length);
        return address;
    }

    public static void free(long ptr) {
        DataHeap.free(ptr);
    }

    static void same(long value, long expected) {
        equal(value, expected);
    }

    public static void main(String[] args) throws Exception {
        Path directory = Path.of(args[0]);
        Path image = Files.createDirectory(directory.resolve("image"));
        Path persist = Files.createDirectory(directory.resolve("persist"));
        Files.writeString(directory.resolve("outside"), "do not mount");
        Files.createSymbolicLink(persist.resolve("outside-link"), directory.resolve("outside"));
        Files.writeString(image.resolve("readme"), "image");
        Files.writeString(persist.resolve("payload.bin"), "AIR");
        var output = new ByteArrayOutputStream();
        var nanos = new AtomicLong(1000);
        var wall = Clock.fixed(Instant.ofEpochSecond(43210), ZoneOffset.UTC);
        try (var heap = new DataHeap(4L << 20); var host = new GuestHostIO(output, wall, nanos::get)) {
            long handle = heap.registerHeap();
            host.mount('T', persist, true);
            host.mount('H', image, false);
            var adam = host.newTask(heap, 'T');
            var peer = host.newTask(heap, 'T');
            Class<?> module = Class.forName("HostIoGuest");
            host.registerCode(module);
            try (var scope = heap.enter(handle); var binding = host.enter(adam)) {
                nanos.set(1_501_000);
                same(GuestHostIO.ticksMicros(), 1500);
                same(GuestHostIO.ticksMillis(), 1);
                long len = DataHeap.calloc(8, 0);
                same((long) module.getMethod("HostIoRoundTrip", long.class).invoke(null, len), 44711);
                equal(output.toString(StandardCharsets.UTF_8), "host io from HolyC\n");
                same((long) module.getMethod("HostIoFrame").invoke(null), 3);
                equal(output.toString(StandardCharsets.UTF_8), "host io from HolyC\nOK\n");
                equal(Files.readString(persist.resolve("copy.bin")), "AIR");
                same(heap.allocation(len).get(ValueLayout.JAVA_LONG, 0), 3);
                long payload = text(heap, "copy.bin");
                long desc = GuestHostIO.open(payload, 1);
                if (desc < 3)
                    throw new AssertionError("open failed");
                long buf = text(heap, "xyz");
                same(GuestHostIO.seek(-1, desc), 1);
                same(GuestHostIO.blockWrite(buf, 1, 3, desc), 1);
                same(GuestHostIO.seek(0, desc), 1);
                same(GuestHostIO.blockRead(buf, 1, 3, desc), 1);
                equal(heap.allocation(buf).getString(0), "AIR");
                same(GuestHostIO.blockRead(buf, 1, 3, desc), 1);
                same(GuestHostIO.blockRead(buf, 1, 1, desc), 0);
                reject(() -> GuestHostIO.blockRead(buf, -1, -1, desc));
                reject(() -> GuestHostIO.blockWrite(buf, 1, 5, desc));
                GuestHostIO.closeFile(desc);
                same(GuestHostIO.seek(0, desc), 0);
                same(GuestHostIO.write(payload, text(heap, "B"), 1), 1);
                equal(Files.readString(persist.resolve("copy.bin")), "BIRxyz");
                same(GuestHostIO.truncate(payload, 3), 1);
                same(GuestHostIO.truncate(payload, 6), 1);
                same(Files.size(persist.resolve("copy.bin")), 6);
                same(GuestHostIO.read(text(heap, "no-file"), len), 0);
                same(heap.allocation(len).get(ValueLayout.JAVA_LONG, 0), 0);
                same(GuestHostIO.exists(text(heap, "/../outside")), 0);
                reject(() -> GuestHostIO.read(text(heap, "outside-link"), len));
                same(GuestHostIO.exists(text(heap, "H:/readme")), 1);
                reject(() -> GuestHostIO.write(text(heap, "H:/readme"), buf, 3));

                long dir = text(heap, "draft");
                same(GuestHostIO.mkdir(dir), 1);
                same(GuestHostIO.promptCd(dir, 0), 1);
                var worker = GuestHostIO.forkCurrent();
                try (var nested = host.enter(worker)) {
                    same(GuestHostIO.exists(payload), 0);
                    same(GuestHostIO.promptCd(text(heap, ".."), 0), 1);
                    same(GuestHostIO.exists(payload), 1);
                    same(GuestHostIO.promptCd(text(heap, "outside-link"), 1), 0);
                    same(GuestHostIO.promptCd(text(heap, "H:/missing"), 1), 0);
                    same(GuestHostIO.promptCd(text(heap, "T:/draft/new"), 1), 1);
                    same(GuestHostIO.promptCd(0, 0), 1);
                    same(GuestHostIO.exists(payload), 1);
                }
                same(GuestHostIO.isDir(text(heap, "new")), 1);
                same(GuestHostIO.exists(payload), 0);
                same(GuestHostIO.promptCd(text(heap, "::/"), 0), 1);
                same(GuestHostIO.exists(payload), 1);
                GuestHostIO.setPwd(dir);
                same(GuestHostIO.exists(payload), 0);
                try (var nested = host.enter(peer)) {
                    same(GuestHostIO.exists(payload), 1);
                }
                same(GuestHostIO.exists(payload), 0);
                same(GuestHostIO.write(text(heap, "inside"), buf, 3), 1);
                GuestHostIO.setPwd(0);
                same(GuestHostIO.isDir(dir), 1);
                long list = GuestHostIO.list();
                var table = heap.allocation(list);
                boolean saw = false;
                for (long i = 0;; i += 8) {
                    long name = table.get(ValueLayout.JAVA_LONG, i);
                    if (name == 0)
                        break;
                    String entry = heap.allocation(name).getString(0);
                    if (entry.equals("copy.bin"))
                        saw = true;
                    if (entry.equals("outside-link"))
                        throw new AssertionError("symlink listed");
                    DataHeap.free(name);
                }
                DataHeap.free(list);
                equal(saw, true);
                same(GuestHostIO.delete(dir), 1);
                same(GuestHostIO.exists(dir), 0);
                same(GuestHostIO.delete(text(heap, "/")), 0);
                long stillOpen = GuestHostIO.open(payload, 0);
                if (stillOpen < 3)
                    throw new AssertionError("expected descriptor remaining for shutdown");
            }
        }
        try (var heap = new DataHeap(1 << 20); var host = new GuestHostIO(output)) {
            host.mount('T', persist, true);
            var task = host.newTask(heap, 'T');
            try (var scope = heap.enter(heap.registerHeap()); var io = host.enter(task)) {
                same(GuestHostIO.fileSize(text(heap, "copy.bin")), 6);
                same(GuestHostIO.exists(text(heap, "draft")), 0);
            }
        }
        equal(Files.readString(directory.resolve("outside")), "do not mount");
        System.out.println(
                "JVM host I/O: compiled HolyC console/clock/file calls and persistence, task cwd, EOF, bounds, and mount isolation passed");
    }
}
