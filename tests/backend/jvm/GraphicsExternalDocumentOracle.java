import java.awt.Rectangle;
import java.awt.Robot;
import java.awt.Window;
import java.awt.event.InputEvent;
import java.awt.event.KeyEvent;
import java.awt.event.WindowEvent;
import java.awt.image.BufferedImage;
import java.io.ByteArrayOutputStream;
import java.io.PrintStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;
import javax.swing.JFrame;
import javax.swing.SwingUtilities;

/** Verify the local viewer on the real guest framebuffer against native HolyC pixels. */
public final class GraphicsExternalDocumentOracle {
    private static BufferedImage paint(JFrame frame) throws Exception {
        var result = new AtomicReference<BufferedImage>();
        SwingUtilities.invokeAndWait(() -> {
            var panel = frame.getContentPane();
            var image = new BufferedImage(panel.getWidth(), panel.getHeight(), BufferedImage.TYPE_INT_RGB);
            var graphics = image.createGraphics();
            try {
                panel.paint(graphics);
            } finally {
                graphics.dispose();
            }
            result.set(image);
        });
        return result.get();
    }

    private static int pixelDifferences(BufferedImage image, byte[] nativeRgb, boolean moved) {
        if (image.getWidth() != 640 || image.getHeight() != 480)
            return Integer.MAX_VALUE;
        int n = 0;
        for (int y = 0; y < 480; y++)
            for (int x = 0; x < 640; x++) {
                // Exclude the live, independently positioned guest pointer cell.
                if (moved ? x >= 632 && y >= 472 : x < 8 && y < 8)
                    continue;
                int k = 3 * (y * 640 + x);
                int expected =
                        (nativeRgb[k] & 255) << 16 | (nativeRgb[k + 1] & 255) << 8 | nativeRgb[k + 2] & 255;
                if ((image.getRGB(x, y) & 0xffffff) != expected)
                    n++;
            }
        return n;
    }

    private static void waitForPixels(
            JFrame frame, byte[] reference, boolean moved, AtomicReference<Throwable> fail) throws Exception {
        long limit = System.nanoTime() + TimeUnit.SECONDS.toNanos(12);
        for (;;) {
            if (fail.get() != null)
                throw new AssertionError("Original DolDoc rendering failed", fail.get());
            int differences = pixelDifferences(paint(frame), reference, moved);
            if (differences == 0)
                return;
            if (System.nanoTime() - limit >= 0)
                throw new AssertionError("Native/JVM viewer pixel differences: " + differences);
            Thread.sleep(25);
        }
    }

    public static void main(String[] args) throws Exception {
        var source = Path.of(args[0]);
        byte[] reference = Files.readAllBytes(Path.of(args[1]));
        if (reference.length != 640 * 480 * 3)
            throw new AssertionError("Native reference is not 640x480 RGB");
        String expected = args[2];
        var fail = new AtomicReference<Throwable>();
        var out = System.out;
        var transcript = new ByteArrayOutputStream();
        var app = Thread.ofPlatform().daemon().start(() -> {
            try (var log = new PrintStream(transcript)) {
                System.setOut(log);
                HcrtImageMain.main(new String[] {"--guest-desktop-open", source.toString()});
            } catch (Throwable error) {
                fail.set(error);
            } finally {
                System.setOut(out);
                out.print(transcript);
            }
        });
        var window = new AtomicReference<JFrame>();
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(15);
        while (window.get() == null && fail.get() == null && System.nanoTime() - deadline < 0) {
            SwingUtilities.invokeAndWait(() -> {
                for (Window w : Window.getWindows())
                    if (w instanceof JFrame f && f.isShowing()
                            && f.getTitle().equals("Aiwnios " + source.getFileName()))
                        window.set(f);
            });
            Thread.sleep(25);
        }
        var active = window.get();
        if (active == null)
            throw new AssertionError("Local DolDoc window did not appear", fail.get());
        try {
            waitForPixels(active, reference, false, fail);
            var bounds = new AtomicReference<Rectangle>();
            SwingUtilities.invokeAndWait(() -> {
                var panel = active.getContentPane();
                bounds.set(new Rectangle(panel.getLocationOnScreen(), panel.getSize()));
            });
            var area = bounds.get();
            Robot robot = new Robot();
            robot.setAutoDelay(60);
            // Real click on the repository document's first link to Asm.DD.
            robot.mouseMove(area.x + 32, area.y + 20);
            robot.mousePress(InputEvent.BUTTON1_DOWN_MASK);
            robot.mouseRelease(InputEvent.BUTTON1_DOWN_MASK);
            robot.keyPress(KeyEvent.VK_CONTROL);
            robot.keyPress(KeyEvent.VK_S);
            robot.keyRelease(KeyEvent.VK_S);
            robot.keyRelease(KeyEvent.VK_CONTROL);
            robot.mouseMove(area.x + 636, area.y + 476);
            // Let the real Window Mgr drain the click and both save key edges.
            Thread.sleep(450);
            waitForPixels(active, reference, true, fail);
        } finally {
            SwingUtilities.invokeAndWait(
                    () -> active.dispatchEvent(new WindowEvent(active, WindowEvent.WINDOW_CLOSING)));
        }
        app.join(15000);
        if (app.isAlive() || fail.get() != null)
            throw new AssertionError("Guest viewer did not close cleanly", fail.get());
        var lines = transcript.toString().lines().toList();
        if (lines.stream().filter(s -> s.startsWith("boot-doldoc-open ")).count() != 1
                || !lines.contains(expected))
            throw new AssertionError("Original document graph differed from native: " + expected);
        var events = lines.stream()
                             .filter(s -> s.startsWith("boot-graphics-input-jobs "))
                             .findFirst()
                             .orElseThrow()
                             .split(" ");
        if (Long.parseLong(events[1]) < 4 || (Long.parseLong(events[2]) & 24) != 24)
            throw new AssertionError("Original window pump did not deliver the click and save keys");
        if (lines.stream().anyMatch(s -> s.startsWith("boot-doldoc-desktop-saved ")))
            throw new AssertionError("Read-only viewer invoked save");
        out.println(
                "guest-local-doldoc 307136 native RGB pixels and exact document graph; link and save inert");
    }
}
