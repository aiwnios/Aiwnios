package aiwnios.runtime;

import air.runtime.NativeCalls;
import java.awt.image.BufferedImage;
import java.io.BufferedOutputStream;
import java.io.OutputStream;
import java.lang.foreign.Arena;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandles;
import java.lang.invoke.MethodType;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;

public final class DisplayHostOracle {
    private static final List<String> inputs = new ArrayList<>();

    private static long key(long c, long s) {
        inputs.add(c + ":" + s);
        return 0;
    }

    private static long mouse(long x, long y, long z, long b) {
        inputs.add(x + ":" + y + ":" + z + ":" + b);
        return 0;
    }

    private static void write(BufferedImage image, OutputStream out) throws Exception {
        byte[] rgb = new byte[GuestDisplay.WIDTH * GuestDisplay.HEIGHT * 3];
        int i = 0;
        for (int y = 0; y < GuestDisplay.HEIGHT; y++)
            for (int x = 0; x < GuestDisplay.WIDTH; x++) {
                int p = image.getRGB(x, y);
                rgb[i++] = (byte) (p >> 16);
                rgb[i++] = (byte) (p >> 8);
                rgb[i++] = (byte) p;
            }
        out.write(rgb);
    }

    private static void registeredInputs(GuestDisplay display) throws Throwable {
        var lookup = MethodHandles.lookup();
        var key = lookup.findStatic(
                DisplayHostOracle.class, "key", MethodType.methodType(long.class, long.class, long.class));
        var mouse = lookup.findStatic(DisplayHostOracle.class, "mouse",
                MethodType.methodType(long.class, long.class, long.class, long.class, long.class));
        long press = GuestDisplay.scanCode(0x1e, true, true, false, false, false, false);
        long release = GuestDisplay.scanCode(0x1e, false, false, true, true, true, true);
        var viewport = GuestDisplay.Viewport.fit(1000, 600);
        if (!viewport.equals(new GuestDisplay.Viewport(100, 0, 800, 600)))
            throw new AssertionError("Wrong viewport");
        // Host producer does not acquire a guest scope.
        var posted = new boolean[4];
        var producer = new Thread(() -> {
            posted[0] = display.postKey(65, press);
            posted[1] = display.postMouse(
                    new GuestDisplay.MouseEvent(GuestDisplay.MouseAction.DOWN, 500, 300, true, 0, 0, 0),
                    viewport);
            posted[2] = display.postKey(65, release);
            posted[3] = display.postKey(0, 0);
        });
        producer.start();
        producer.join();
        if (!posted[0] || !posted[1] || !posted[2] || posted[3] || display.drainInput(5) != 0
                || !inputs.isEmpty())
            throw new AssertionError("Input before gate or bounded queue failed");
        try (var a = NativeCalls.registerManaged(key, "JJ:J");
                var b = NativeCalls.registerManaged(mouse, "JJJJ:J")) {
            GuestDisplay.setKeyboardCallback(a.handle());
            GuestDisplay.setMouseCallback(b.handle());
            if (display.drainInput(2) != 2 || inputs.size() != 2 || display.drainInput(10) != 1
                    || display.drainInput(10) != 0
                    || !inputs.equals(List.of("65:" + press, "320:240:0:2", "65:" + release)))
                throw new AssertionError("Input ordering or translation incorrect: " + inputs);
        }
        display.postKey(0, 0);
        try {
            display.drainInput(1);
            throw new AssertionError("Revoked guest callback invoked");
        } catch (IllegalArgumentException expected) {
        }
    }

    public static void main(String[] args) throws Throwable {
        var guest = Class.forName("DisplayFixture");
        var paint = guest.getMethod("DisplayPaint", long.class, long.class);
        try (var heap = new DataHeap(4 << 20); var display = new GuestDisplay(heap, 3);
                var scope = heap.enter(heap.registerHeap()); var graphics = display.enter();
                var output = new BufferedOutputStream(Files.newOutputStream(Path.of(args[0])))) {
            long pointer = DataHeap.calloc(659L * 480, 0);
            try {
                guest.getMethod("DisplayOpen").invoke(null);
                display.image().setRGB(0, 0, 0x112233);
                if (display.image().getRGB(0, 0) == 0xff112233
                        || (long) guest.getMethod("DisplayBusy").invoke(null) != 0)
                    throw new AssertionError("Framebuffer snapshot aliases presenter");
                int[] rgb = new int[GuestDisplay.WIDTH * GuestDisplay.HEIGHT];
                long frame = -1;
                for (long i = 0; i < 5; i++) {
                    paint.invoke(null, pointer, i);
                    var snapshot = display.image();
                    frame = display.copyFrameIfNew(frame, rgb);
                    if (frame != i + 1)
                        throw new AssertionError("Presenter frame number is out of sync");
                    for (int j = 0; j < rgb.length; j++)
                        if ((snapshot.getRGB(j % GuestDisplay.WIDTH, j / GuestDisplay.WIDTH) & 0xffffff)
                                != rgb[j])
                            throw new AssertionError("Presenter pixels differ from the snapshot");
                    rgb[0] = -1;
                    if (display.copyFrameIfNew(frame, rgb) != frame || rgb[0] != -1)
                        throw new AssertionError("Unchanged frame copied again");
                    write(snapshot, output);
                }
                paint.invoke(null, pointer, 5L);
                if (display.frameNumber() != 5)
                    throw new AssertionError("Invalid pitch published a frame");
                try {
                    GuestDisplay.updateScreen(pointer + 659L * 479, 640, 2, 659);
                    throw new AssertionError("Out-of-range framebuffer accepted");
                } catch (IndexOutOfBoundsException expected) {
                }
                registeredInputs(display);
            } finally {
                DataHeap.free(pointer);
            }
            try (var staticArea = Arena.ofConfined()) {
                var tiny = staticArea.allocate(1);
                tiny.set(ValueLayout.JAVA_BYTE, 0, (byte) 0xab);
                try (var registration = display.registerFramebuffer(tiny)) {
                    GuestDisplay.updateScreen(tiny.address(), 1, 1, 1);
                }
                try {
                    GuestDisplay.updateScreen(tiny.address(), 1, 1, 1);
                    throw new AssertionError("Unregistered framebuffer accepted");
                } catch (IllegalArgumentException expected) {
                }
            }
            if (args.length > 1)
                try (var window = GuestWindow.open(display, "Aiwnios JVM test")) {
                    long stop = System.nanoTime() + 2_000_000_000L;
                    while (window.presentedFrame() != display.frameNumber() && System.nanoTime() < stop)
                        Thread.sleep(20);
                    if (window.presentedFrame() != display.frameNumber() || window.closeRequested()
                            || window.droppedInput() != 0)
                        throw new AssertionError("Desktop window did not present");
                    System.out.println("Java desktop rendered guest frame " + window.presentedFrame());
                }
        }
        System.out.println(
                "JVM framebuffer: five full RGB snapshots, bounded memory, FIFO input, and managed callback revocation");
    }
}
