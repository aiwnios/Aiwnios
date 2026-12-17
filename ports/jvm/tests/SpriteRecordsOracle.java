package aiwnios.runtime;

import java.io.PrintStream;
import java.lang.foreign.MemorySegment;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;

import static java.lang.foreign.ValueLayout.*;

/** Compare unmodified packed sprites with native PAL8 buffers in the packaged graphics boot. */
public final class SpriteRecordsOracle {
    private static void rejected(long dc, long pointer) throws Throwable {
        try {
            HcrtSprite.typeMask(pointer);
            throw new AssertionError("Invalid sprite mask accepted");
        } catch (IllegalArgumentException expected) {
        }
        try {
            HcrtSprite.plot(dc, 0, 0, 0, pointer, 0);
            throw new AssertionError("Invalid sprite drawn");
        } catch (IllegalArgumentException expected) {
        }
    }

    private static long payload(byte[] data) {
        long p = DataHeap.malloc(data.length, 0);
        if (p == 0)
            throw new OutOfMemoryError();
        DataHeap.View.copy(
                MemorySegment.ofArray(data), 0, DataHeap.currentOwner().viewBase(p), 0, data.length);
        return p;
    }

    private static void malformed(long dc) throws Throwable {
        // Exact-size allocations: neither a trailing NUL nor an extra packed
        // direction byte may be read from allocator padding.
        var shortText = new byte[10];
        shortText[0] = 27;
        shortText[9] = 'A';
        var box = new byte[10];
        box[0] = 28; // Valid empty string, missing SPT_END.
        for (var data : new byte[][] {shortText, box, new byte[] {27, 0}, new byte[] {22, 0}}) {
            long p = payload(data);
            try {
                rejected(dc, p);
            } finally {
                DataHeap.free(p);
            }
        }
        for (int steps : new int[] {-1, 3, 8193}) {
            // Three steps require two bytes; only one is present. For the
            // oversized count provide all bytes so the count guard is tested.
            byte[] data = new byte[steps > 8192 ? 13 + (steps * 3 + 7) / 8 + 1 : 14];
            ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN).put((byte) 9).putInt(steps);
            long p = payload(data);
            try {
                rejected(dc, p);
            } finally {
                DataHeap.free(p);
            }
        }
    }

    private static void exercise() throws Throwable {
        var owner = DataHeap.currentOwner();
        var translated = HcrtSprite.checked(
                MethodHandles.publicLookup().findStatic(Class.forName("HcrtSpriteRaster"), "Sprite3B",
                        MethodType.methodType(
                                void.class, long.class, long.class, long.class, long.class, long.class)));
        var size = HcrtSprite.checkedEdit("SpriteSize",
                MethodHandles.publicLookup().findStatic(Class.forName("HcrtSpriteEdit"), "SpriteSize",
                        MethodType.methodType(long.class, long.class)));
        long dc = HcrtGraphics.createDevice(640, 192, 0, 0);
        try {
            long body = owner.viewBase(dc).get(JAVA_LONG_UNALIGNED, HcrtRaster.layout(5));
            for (String line : Files.readAllLines(Path.of("cases.txt"))) {
                String[] parts = line.split(" ");
                String file = "S" + parts[0], name = parts[4];
                long x = Long.parseLong(parts[1]), y = Long.parseLong(parts[2]),
                     mask = Long.parseLong(parts[3]);
                byte[] data = Files.readAllBytes(Path.of(file + ".bin"));
                long p = payload(data);
                try {
                    var bytes = owner.viewBase(p);
                    if ((long) size.invokeExact(p) != data.length || HcrtSprite.typeMask(p) != mask)
                        throw new AssertionError("Layout mismatch: " + name);
                    for (String op : new String[] {"Sprite3", "Sprite3B"}) {
                        HcrtGraphics.fillDevice(dc, 7);
                        if (op.equals("Sprite3"))
                            HcrtSprite.plot(dc, x, y, 0, p, 0);
                        else
                            translated.invokeExact(dc, x, y, 0L, p);
                        byte[] expected = Files.readAllBytes(Path.of(file + "-" + op + ".bin"));
                        int idx = Arrays.mismatch(expected, owner.viewBase(body).toArray(JAVA_BYTE));
                        if (idx >= 0)
                            throw new AssertionError(
                                    name + "/" + op + " mismatch at " + (idx % 640) + "," + (idx / 640));
                        if (!Arrays.equals(bytes.toArray(JAVA_BYTE), data))
                            throw new AssertionError("Sprite mutated: " + name);
                    }
                    bytes.set(JAVA_BYTE, data.length - 1, (byte) 27);
                    rejected(dc, p);
                } finally {
                    DataHeap.free(p);
                }
                rejected(dc, p);
            }
            malformed(dc);
        } finally {
            HcrtGraphics.deleteDevice(dc);
        }
    }

    public static void main(String[] args) throws Exception {
        // Observe the graphics self-test while its real font, callbacks and
        // heap are live on this thread. No test hooks in the production image.
        var out = System.out;
        var observer = new PrintStream(out) {
            boolean tested;
            @Override
            public void println(String line) {
                super.println(line);
                if (line != null && line.startsWith("boot-graphics-sprite ")) {
                    try {
                        exercise();
                        tested = true;
                    } catch (Throwable failure) {
                        throw new AssertionError(failure);
                    }
                }
            }
        };
        try {
            System.setOut(observer);
            Class.forName("HcrtImageMain")
                    .getMethod("main", String[].class)
                    .invoke(null, (Object) new String[] {"--self-test"});
        } finally {
            System.setOut(out);
        }
        if (!observer.tested)
            throw new AssertionError("No graphics boot");
    }
}
