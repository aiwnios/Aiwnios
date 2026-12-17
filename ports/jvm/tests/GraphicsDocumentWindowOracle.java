import java.awt.Robot;
import java.awt.Point;
import java.awt.event.InputEvent;
import java.awt.Window;
import java.awt.event.KeyEvent;
import java.awt.event.WindowEvent;
import java.awt.image.BufferedImage;
import java.io.ByteArrayOutputStream;
import java.io.PrintStream;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.HexFormat;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;
import java.util.function.Predicate;
import java.util.zip.CRC32;
import javax.swing.JFrame;
import javax.swing.SwingUtilities;

/** Verify real key -> scheduled HolyC document -> render -> menu -> virtual disk. */
public final class GraphicsDocumentWindowOracle {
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

    private static long lineRange(BufferedImage image, int left, int right) {
        CRC32 crc = new CRC32();
        for (int y = 0; y < 8; y++)
            for (int x = left; x < right; x++) {
                int value = image.getRGB(x, y);
                crc.update(value >>> 16);
                crc.update(value >>> 8);
                crc.update(value);
            }
        return crc.getValue();
    }

    private static boolean textVisible(BufferedImage image) {
        int base = image.getRGB(0, 0);
        int different = 0;
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 180; x++)
                if (image.getRGB(x, y) != base)
                    different++;
        return different > 20;
    }

    private static BufferedImage waitFrame(JFrame frame, AtomicReference<Throwable> error,
            Predicate<BufferedImage> condition, String failure) throws Exception {
        long end = System.nanoTime() + TimeUnit.SECONDS.toNanos(10);
        do {
            if (error.get() != null)
                throw new AssertionError("Guest editor failed", error.get());
            BufferedImage image = paint(frame);
            if (condition.test(image))
                return image;
            Thread.sleep(25);
        } while (System.nanoTime() - end < 0);
        throw new AssertionError(failure);
    }

    public static void main(String[] args) throws Exception {
        var failure = new AtomicReference<Throwable>();
        var output = System.out;
        var captured = new ByteArrayOutputStream();
        var app = Thread.ofPlatform().daemon().start(() -> {
            try (var capture = new PrintStream(captured)) {
                System.setOut(capture);
                HcrtImageMain.main(new String[] {"--guest-desktop-doldoc"});
            } catch (Throwable t) {
                failure.set(t);
            } finally {
                System.setOut(output);
                output.print(captured);
            }
        });
        var window = new AtomicReference<JFrame>();
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(16);
        while (window.get() == null && failure.get() == null && System.nanoTime() - deadline < 0) {
            SwingUtilities.invokeAndWait(() -> {
                for (Window w : Window.getWindows())
                    if (w instanceof JFrame f && f.isShowing() && f.getTitle().equals("Aiwnios HolyC DolDoc"))
                        window.set(f);
            });
            Thread.sleep(25);
        }
        JFrame frame = window.get();
        if (frame == null)
            throw new AssertionError("Verified editor window did not appear", failure.get());
        try {
            var first = waitFrame(frame, failure, GraphicsDocumentWindowOracle::textVisible,
                    "Original DolDoc did not draw document text");
            Robot robot = new Robot();
            robot.setAutoDelay(45);
            var position = new AtomicReference<Point>();
            SwingUtilities.invokeAndWait(() -> position.set(frame.getContentPane().getLocationOnScreen()));
            robot.mouseMove(position.get().x + 18, position.get().y + 4);
            robot.mousePress(InputEvent.BUTTON1_DOWN_MASK);
            Thread.sleep(150);
            robot.mouseRelease(InputEvent.BUTTON1_DOWN_MASK);
            waitFrame(frame, failure,
                    img
                    -> lineRange(img, 16, 24) != lineRange(first, 16, 24),
                    "Original window click did not position the guest caret");
            // Measure the shifted glyphs, not the blinking caret's cell.
            long initial = lineRange(first, 32, 180);
            robot.keyPress(KeyEvent.VK_X);
            robot.keyRelease(KeyEvent.VK_X);
            robot.keyPress(KeyEvent.VK_Z);
            robot.keyRelease(KeyEvent.VK_Z);
            Thread.sleep(200); // Let the original manager paint both inserted characters.
            var withExtra = waitFrame(frame, failure,
                    img
                    -> lineRange(img, 32, 180) != initial && textVisible(img),
                    "Physical keystrokes did not edit visible guest text");
            long extra = lineRange(withExtra, 32, 180);
            robot.keyPress(KeyEvent.VK_BACK_SPACE);
            robot.keyRelease(KeyEvent.VK_BACK_SPACE);
            var edited = waitFrame(frame, failure,
                    img
                    -> lineRange(img, 32, 180) != extra && textVisible(img),
                    "Backspace did not delete the extra character from visible guest text");
            long changed = lineRange(edited, 32, 180);
            robot.keyPress(KeyEvent.VK_ALT);
            waitFrame(frame, failure,
                    img -> (img.getRGB(48, 0) & 0xffffff) == 0xffff55, "Physical Alt did not open File");
            robot.keyPress(KeyEvent.VK_DOWN);
            Thread.sleep(250);
            robot.keyRelease(KeyEvent.VK_DOWN);
            waitFrame(frame, failure,
                    img
                    -> (img.getRGB(48, 8) & 0xffffff) == 0xffff55,
                    "Physical Down did not select File > Save");
            robot.keyRelease(KeyEvent.VK_ALT);
            waitFrame(frame, failure,
                    img
                    -> (img.getRGB(48, 8) & 0xffffff) != 0xffff55 && textVisible(img),
                    "Edited document menu did not close after Save");
            Thread.sleep(150);
            output.printf("guest-doldoc-window text CRC %08x -> %08x%n", initial, changed);
        } finally {
            SwingUtilities.invokeAndWait(
                    () -> frame.dispatchEvent(new WindowEvent(frame, WindowEvent.WINDOW_CLOSING)));
        }
        app.join(15000);
        if (app.isAlive() || failure.get() != null)
            throw new AssertionError("DolDoc did not close cleanly", failure.get());
        byte[] expected = "alxpha $$ literal\nbeta\tsecond\n".getBytes(StandardCharsets.US_ASCII);
        String digest = HexFormat.of().formatHex(MessageDigest.getInstance("SHA-256").digest(expected));
        String marker = "boot-doldoc-desktop-saved " + expected.length + " " + digest;
        if (!captured.toString().lines().anyMatch(marker::equals))
            throw new AssertionError(
                    "File > Save did not replace the temporary file with the exact edited DolDoc");
        output.println(
                "guest-doldoc-window original pointer caret, insert/backspace, rendered text and menu save passed");
    }
}
