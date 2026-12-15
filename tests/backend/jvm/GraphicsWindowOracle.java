import java.io.ByteArrayOutputStream;
import java.io.PrintStream;
import java.awt.Rectangle;
import java.awt.Robot;
import java.awt.Window;
import java.awt.event.InputEvent;
import java.awt.event.KeyEvent;
import java.awt.event.WindowEvent;
import java.awt.image.BufferedImage;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;
import java.util.zip.CRC32;
import javax.swing.JFrame;
import javax.swing.SwingUtilities;

/** Verify the desktop shows actual guest pixels and reflects real keyboard input. */
public final class GraphicsWindowOracle {
    // RGB CRC-32 of the two independently generated native GrUpdateScrn frames.
    private static final long STANDARD = 0xa1caaa24L, AUXILIARY = 0x7225b50aL;

    private static long checksum(BufferedImage image) {
        CRC32 crc = new CRC32();
        for (int y = 0; y < image.getHeight(); y++)
            for (int x = 0; x < image.getWidth(); x++) {
                int rgb = image.getRGB(x, y);
                crc.update(rgb >>> 16);
                crc.update(rgb >>> 8);
                crc.update(rgb);
            }
        return crc.getValue();
    }

    private static BufferedImage paint(JFrame frame) throws Exception {
        var result = new AtomicReference<BufferedImage>();
        SwingUtilities.invokeAndWait(() -> {
            var panel = frame.getContentPane();
            var img = new BufferedImage(panel.getWidth(), panel.getHeight(), BufferedImage.TYPE_INT_RGB);
            var g = img.createGraphics();
            try {
                panel.paint(g);
            } finally {
                g.dispose();
            }
            result.set(img);
        });
        return result.get();
    }

    private static boolean guestColors(BufferedImage image) {
        int base = image.getRGB(0, 0) & 0xffffff;
        if (base != 0x0000aa)
            return false;
        int glyph = 0;
        for (int y = 32; y < 96; y++)
            for (int x = 32; x < 400; x++)
                if ((image.getRGB(x, y) & 0xffffff) == 0xffffff)
                    glyph++;
        return glyph > 20;
    }

    public static void main(String[] args) throws Exception {
        var failure = new AtomicReference<Throwable>();
        var captured = new ByteArrayOutputStream();
        var output = System.out;
        var app = Thread.ofPlatform().daemon().start(() -> {
            try (var capture = new PrintStream(captured)) {
                System.setOut(capture);
                HcrtImageMain.main(new String[] {"--guest-desktop"});
            } catch (Throwable error) {
                failure.set(error);
            } finally {
                System.setOut(output);
                output.print(captured);
            }
        });
        var window = new AtomicReference<JFrame>();
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(15);
        while (window.get() == null && failure.get() == null && System.nanoTime() - deadline < 0) {
            SwingUtilities.invokeAndWait(() -> {
                for (Window w : Window.getWindows())
                    if (w instanceof JFrame f && f.isShowing()
                            && f.getTitle().equals("Aiwnios native HolyC frame"))
                        window.set(f);
            });
            Thread.sleep(25);
        }
        JFrame frame = window.get();
        if (frame == null)
            throw new AssertionError("Guest window did not appear", failure.get());
        try {
            var bounds = new AtomicReference<Rectangle>();
            SwingUtilities.invokeAndWait(() -> {
                var screen = frame.getContentPane();
                bounds.set(new Rectangle(screen.getLocationOnScreen(), screen.getSize()));
            });
            var area = bounds.get();
            if (area.width != 640 || area.height != 480)
                throw new AssertionError(area);
            Robot robot = new Robot();
            robot.setAutoDelay(45);
            BufferedImage first;
            long time = System.nanoTime() + TimeUnit.SECONDS.toNanos(12);
            do {
                if (failure.get() != null)
                    throw new AssertionError("Guest desktop task failed", failure.get());
                first = paint(frame);
                if (System.nanoTime() - time >= 0)
                    throw new AssertionError("No visible HolyC framebuffer");
                Thread.sleep(20);
            } while (!guestColors(first) || checksum(first) != STANDARD);
            long before = checksum(first);
            robot.mouseMove(area.x + 150, area.y + 150);
            robot.mousePress(InputEvent.BUTTON1_DOWN_MASK);
            robot.mouseRelease(InputEvent.BUTTON1_DOWN_MASK);
            robot.keyPress(KeyEvent.VK_X);
            robot.keyRelease(KeyEvent.VK_X);
            robot.keyPress(KeyEvent.VK_CONTROL);
            robot.keyPress(KeyEvent.VK_ALT);
            robot.keyPress(KeyEvent.VK_F);
            robot.keyRelease(KeyEvent.VK_F);
            robot.keyRelease(KeyEvent.VK_ALT);
            robot.keyRelease(KeyEvent.VK_CONTROL);
            time = System.nanoTime() + TimeUnit.SECONDS.toNanos(10);
            long after;
            do {
                if (failure.get() != null)
                    throw new AssertionError("Guest desktop task failed", failure.get());
                after = checksum(paint(frame));
                if (System.nanoTime() - time >= 0)
                    throw new AssertionError("Real key did not change the guest frame");
                Thread.sleep(20);
            } while (after != AUXILIARY);
            output.printf(
                    "guest-graphics-window 640x480 keyboard changed pixels: %08x -> %08x%n", before, after);
            robot.keyPress(KeyEvent.VK_ALT);
            time = System.nanoTime() + TimeUnit.SECONDS.toNanos(6);
            while ((paint(frame).getRGB(48, 0) & 0xffffff) != 0xffff55) {
                if (failure.get() != null)
                    throw new AssertionError("Guest menu failed", failure.get());
                if (System.nanoTime() - time >= 0)
                    throw new AssertionError("Physical Alt did not open File menu");
                Thread.sleep(25);
            }
            robot.keyPress(KeyEvent.VK_DOWN);
            Thread.sleep(250); // Ensure the original bitmap observes the press before the release.
            robot.keyRelease(KeyEvent.VK_DOWN);
            time = System.nanoTime() + TimeUnit.SECONDS.toNanos(6);
            while ((paint(frame).getRGB(48, 8) & 0xffffff) != 0xffff55) {
                if (failure.get() != null)
                    throw new AssertionError("Guest menu failed", failure.get());
                if (System.nanoTime() - time >= 0)
                    throw new AssertionError("Down did not select File > Save");
                Thread.sleep(25);
            }
            robot.keyRelease(KeyEvent.VK_ALT);
            time = System.nanoTime() + TimeUnit.SECONDS.toNanos(6);
            while (checksum(paint(frame)) != AUXILIARY) {
                if (failure.get() != null)
                    throw new AssertionError("Guest menu failed", failure.get());
                if (System.nanoTime() - time >= 0)
                    throw new AssertionError("Menu did not close after Alt release");
                Thread.sleep(25);
            }

        } finally {
            SwingUtilities.invokeAndWait(
                    () -> frame.dispatchEvent(new WindowEvent(frame, WindowEvent.WINDOW_CLOSING)));
        }
        app.join(15000);
        if (app.isAlive() || failure.get() != null)
            throw new AssertionError("Guest UI did not close cleanly", failure.get());
        String line =
                captured.toString()
                        .lines()
                        .filter(s -> s.startsWith("boot-graphics-input-jobs "))
                        .findFirst()
                        .orElseThrow(()
                                             -> new AssertionError(
                                                     "Original window pump produced no guest Jobs report"));
        String[] parts = line.split(" ");
        if (Long.parseLong(parts[1]) < 5 || Long.parseLong(parts[2]) != 31)
            throw new AssertionError(
                    "WinMgr lost real pointer, X down/up, or the real menu command: " + line);
        output.println(
                "guest-graphics-menu physical Alt+Down selected File > Save and delivered its Ctrl+S jobs");
    }
}
